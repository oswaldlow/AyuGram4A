#pragma once

namespace tg3ds::platform {

// Call after init_audio_player and pass its success result. This service uses
// DSP channel 1 only; the audio player owns channel 0 and DSP initialization.
void init_notifications(bool audio_ready);
void configure_notifications(bool sound_enabled, bool led_enabled,
                             bool pocket_mode);
// The controller must already have excluded muted/silent/replayed messages.
void notify_incoming();
void pump_notifications();
// Last successful shell query, updated by pump. False when unavailable.
bool notifications_shell_closed();
// True when the shell service answered, so a "lid open" reading is a real
// reading rather than the fallback for an unavailable service.
bool notifications_shell_known();
// The APT lid policy actually in force. Pocket mode reports false here; a
// pocket-mode session that still reports true never took effect.
bool notifications_sleep_allowed();
// Stop current light/sound before an actual suspend or shutdown.
void suspend_notifications();
// Call before shutdown_audio_player; restores normal lid sleep behavior.
void shutdown_notifications();

}  // namespace tg3ds::platform
