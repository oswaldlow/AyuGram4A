// Sporegram — the notification sound.
//
// One sound, synthesised rather than shipped. A .wav in romfs would be another
// asset to license and another file to keep in step with the build; two sine
// tones with a short envelope are forty lines and no dependency, and a short
// rising pair is what a message notification sounds like on every platform.
//
// SDL's audio device is used rather than `audout` directly: SDL is already
// linked and initialised here, it mixes with whatever else the console is
// playing, and it costs nothing when the device cannot be opened — every
// function below is a no-op then, which is the correct behaviour for a sound.

#pragma once

#include <cstdint>

namespace sporegram::ui::sound {

// Opens the device. Safe to call when audio is unavailable: everything after
// simply does nothing.
bool init();
void shutdown();

// Plays the notification. Ignored while one is already sounding, so twenty
// messages arriving at once are one sound rather than twenty overlapping.
void notify();

// Frame 07's switch. Off, `notify` returns immediately.
void set_enabled(bool enabled);
bool enabled();

// ── The one audio device ────────────────────────────────────────────────────
//
// The console's SDL backend serves **one** output device, so this module owns
// it and everything else borrows. Video used to close this one and open its
// own; that is a race — the first clip after start-up found the device still
// busy and played silently, while later ones succeeded. One owner has no race
// to lose.
//
// The format is fixed at 48 kHz stereo 16-bit, which is what a video's audio
// resamples to anyway; the notification tone is synthesised into it.
int rate();
int channels();

// Appends PCM in that format. Used by the video player for its own track.
void queue_pcm(const void* data, std::uint32_t bytes);
std::uint32_t queued_bytes();
void clear_queue();

// While playback holds the stream, a notification tone must not be appended:
// it would arrive after everything already buffered — late, and counted by the
// player's own audio clock as if it were part of the film.
void set_exclusive(bool exclusive);

// Stops and starts the device itself, for a player's pause. The queue keeps
// what it holds.
void pause(bool paused);

}  // namespace sporegram::ui::sound
